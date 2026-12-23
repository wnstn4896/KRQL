#include "storage/crc32c.h"

#include <array>

namespace krql {
namespace {

// 바이트 하나를 처리한 결과 256가지를 컴파일할 때 미리 계산한다.
constexpr std::array<std::uint32_t, 256> make_table() {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < table.size(); ++i) {
        std::uint32_t value = i;
        for (int bit = 0; bit < 8; ++bit) {
            value = (value >> 1U) ^ ((value & 1U) != 0 ? 0x82F63B78U : 0U);
        }
        table[i] = value;
    }
    return table;
}

constexpr auto kTable = make_table();

}  // namespace

std::uint32_t crc32c(std::span<const std::uint8_t> data) {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const std::uint8_t byte : data) {
        crc = (crc >> 8U) ^ kTable[(crc ^ byte) & 0xFFU];
    }
    return crc ^ 0xFFFFFFFFU;
}

}  // namespace krql
