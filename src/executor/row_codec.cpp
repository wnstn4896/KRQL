#include "executor/row_codec.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

#include "storage/storage_error.h"

namespace krql {

void Encoder::integer(std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        bytes_.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

void Encoder::string(const std::string& text) {
    if (text.size() > std::numeric_limits<std::uint16_t>::max()) {
        throw std::logic_error("저장하기에 너무 긴 문자열입니다");
    }
    u16(static_cast<std::uint16_t>(text.size()));
    bytes_.insert(bytes_.end(), text.begin(), text.end());
}

std::span<const std::uint8_t> Decoder::take(std::size_t size) {
    if (bytes_.size() < size) {
        fail("행의 내용이 정의보다 짧습니다");
    }
    const auto taken = bytes_.first(size);
    bytes_ = bytes_.subspan(size);
    return taken;
}

std::uint64_t Decoder::integer(std::size_t size) {
    std::uint64_t value = 0;
    std::size_t shift = 0;
    for (const std::uint8_t byte : take(size)) {
        value |= static_cast<std::uint64_t>(byte) << shift;
        shift += 8;
    }
    return value;
}

std::string Decoder::string() {
    const auto text = take(u16());
    return {text.begin(), text.end()};
}

void Decoder::finish() const {
    if (!bytes_.empty()) {
        fail("행의 내용이 정의보다 깁니다");
    }
}

void Decoder::fail(const std::string& message) const {
    throw StorageError(StorageErrorCode::S010, target_, message);
}

std::vector<std::uint8_t> encode_row(const Row& row) {
    Encoder out;
    for (const Value& value : row) {
        if (const auto* integer = std::get_if<std::int64_t>(&value)) {
            out.i64(*integer);
        } else {
            out.string(std::get<std::string>(value));
        }
    }
    return out.bytes();
}

Row decode_row(std::span<const std::uint8_t> bytes, const std::vector<ColumnDefinition>& columns,
               const std::string& target) {
    Decoder in(bytes, target);
    Row row;
    row.reserve(columns.size());
    for (const ColumnDefinition& column : columns) {
        if (column.type == ColumnType::Int) {
            row.emplace_back(in.i64());
        } else {
            row.emplace_back(in.string());
        }
    }
    in.finish();
    return row;
}

std::size_t count_characters(const std::string& text) {
    return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), [](char c) {
        return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U;
    }));
}

}  // namespace krql
