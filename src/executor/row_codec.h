#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "parser/ast.h"

namespace krql {

using Row = std::vector<Value>;

// 정수는 리틀 엔디언, 문자열은 `바이트 수 2바이트 + 내용`으로 이어 쓴다.
class Encoder {
public:
    void u8(std::uint8_t value) { integer(value, 1); }
    void u16(std::uint16_t value) { integer(value, 2); }
    void u32(std::uint32_t value) { integer(value, 4); }
    void i64(std::int64_t value) { integer(static_cast<std::uint64_t>(value), 8); }
    void string(const std::string& text);

    const std::vector<std::uint8_t>& bytes() const { return bytes_; }

private:
    void integer(std::uint64_t value, std::size_t size);

    std::vector<std::uint8_t> bytes_;
};

// Encoder가 쓴 것을 읽는다. 내용이 모자라거나 남으면 S010을 던진다.
// target은 오류에 적을 대상이다. bytes보다 오래 쓰면 안 된다.
class Decoder {
public:
    Decoder(std::span<const std::uint8_t> bytes, std::string target)
        : bytes_(bytes), target_(std::move(target)) {}

    std::uint8_t u8() { return static_cast<std::uint8_t>(integer(1)); }
    std::uint16_t u16() { return static_cast<std::uint16_t>(integer(2)); }
    std::uint32_t u32() { return static_cast<std::uint32_t>(integer(4)); }
    std::int64_t i64() { return static_cast<std::int64_t>(integer(8)); }
    std::string string();

    void finish() const;
    [[noreturn]] void fail(const std::string& message) const;

private:
    std::span<const std::uint8_t> take(std::size_t size);
    std::uint64_t integer(std::size_t size);

    std::span<const std::uint8_t> bytes_;
    std::string target_;
};

// UTF-8에서 글자의 첫 바이트만 센다. 파서가 올바른 UTF-8만 넘겨준다.
std::size_t count_characters(const std::string& text);

// 값의 자료형과 개수는 부르는 쪽이 이미 확인했어야 한다.
std::vector<std::uint8_t> encode_row(const Row& row);

Row decode_row(std::span<const std::uint8_t> bytes, const std::vector<ColumnDefinition>& columns,
               const std::string& target);

}  // namespace krql
