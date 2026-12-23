#include "executor/catalog.h"

#include <algorithm>
#include <utility>

#include "executor/row_codec.h"
#include "storage/storage_error.h"

namespace krql {
namespace {

constexpr std::uint8_t kTableRecord = 1;
constexpr std::uint8_t kIndexRecord = 2;
constexpr std::uint8_t kIntColumn = 1;
constexpr std::uint8_t kStringColumn = 2;

PageId catalog_root(BufferPool& pool) {
    const PageId root = header_catalog_root(pool.fetch(0).page());
    if (root == kNoPage) {
        throw StorageError(StorageErrorCode::S010, page_name(0), "카탈로그가 없습니다");
    }
    return root;
}

bool decode_flag(Decoder& in) {
    const std::uint8_t value = in.u8();
    if (value > 1) {
        in.fail("카탈로그의 표시 값이 올바르지 않습니다");
    }
    return value == 1;
}

ColumnDefinition decode_column(Decoder& in) {
    ColumnDefinition column{};
    column.name = in.string();
    const std::uint8_t type = in.u8();
    if (type != kIntColumn && type != kStringColumn) {
        in.fail("알 수 없는 자료형입니다");
    }
    column.type = type == kIntColumn ? ColumnType::Int : ColumnType::String;
    column.length = in.u16();
    column.primary_key = decode_flag(in);
    return column;
}

}  // namespace

std::optional<std::size_t> TableInfo::find_column(const std::string& column) const {
    for (std::size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].name == column) {
            return i;
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> TableInfo::primary_key() const {
    for (std::size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].primary_key) {
            return i;
        }
    }
    return std::nullopt;
}

std::vector<std::uint8_t> encode_table(const TableInfo& table) {
    Encoder out;
    out.u8(kTableRecord);
    out.string(table.name);
    out.u32(table.directory);
    out.u16(static_cast<std::uint16_t>(table.columns.size()));
    for (const ColumnDefinition& column : table.columns) {
        const bool is_string = column.type == ColumnType::String;
        out.string(column.name);
        out.u8(is_string ? kStringColumn : kIntColumn);
        out.u16(is_string ? static_cast<std::uint16_t>(column.length) : std::uint16_t{0});
        out.u8(column.primary_key ? 1 : 0);
    }
    return out.bytes();
}

std::vector<std::uint8_t> encode_index(const IndexInfo& index) {
    Encoder out;
    out.u8(kIndexRecord);
    out.string(index.name);
    out.string(index.table);
    out.u16(static_cast<std::uint16_t>(index.column));
    out.u32(index.root);
    out.u8(index.primary ? 1 : 0);
    return out.bytes();
}

std::variant<TableInfo, IndexInfo> decode_definition(RowId location,
                                                     std::span<const std::uint8_t> bytes) {
    Decoder in(bytes, page_name(location.page));
    const std::uint8_t kind = in.u8();
    if (kind == kTableRecord) {
        TableInfo table;
        table.location = location;
        table.name = in.string();
        table.directory = in.u32();
        const std::size_t count = in.u16();
        for (std::size_t i = 0; i < count; ++i) {
            table.columns.push_back(decode_column(in));
        }
        in.finish();
        return table;
    }
    if (kind == kIndexRecord) {
        IndexInfo index;
        index.location = location;
        index.name = in.string();
        index.table = in.string();
        index.column = in.u16();
        index.root = in.u32();
        index.primary = decode_flag(in);
        in.finish();
        return index;
    }
    in.fail("알 수 없는 종류의 카탈로그 정의입니다");
}

std::string primary_index_name(const std::string& table) {
    return table + ".기본키";
}

void Catalog::create(BufferPool& pool) {
    const PageId root = Table::create(pool);
    set_header_catalog_root(pool.fetch(0).mutable_page(), root);
}

Catalog::Catalog(BufferPool& pool) : rows_(pool, catalog_root(pool)) {
    auto cursor = rows_.scan();
    while (const auto row = cursor.next()) {
        load(row->id, row->bytes);
    }
    check_indexes();
}

void Catalog::load(RowId location, std::span<const std::uint8_t> bytes) {
    auto definition = decode_definition(location, bytes);
    bool added = false;
    if (auto* table = std::get_if<TableInfo>(&definition)) {
        const std::string name = table->name;
        added = tables_.emplace(name, std::move(*table)).second;
    } else {
        auto& index = std::get<IndexInfo>(definition);
        const std::string name = index.name;
        added = indexes_.emplace(name, std::move(index)).second;
    }
    if (!added) {
        throw StorageError(StorageErrorCode::S010, page_name(location.page),
                           "카탈로그에 같은 이름의 정의가 두 개 있습니다");
    }
}

void Catalog::check_indexes() const {
    for (const auto& [name, index] : indexes_) {
        const TableInfo* table = find_table(index.table);
        if (table == nullptr || index.column >= table->columns.size()) {
            throw StorageError(StorageErrorCode::S010, page_name(index.location.page),
                               "인덱스 [" + name + "]의 테이블이나 열이 없습니다");
        }
    }
    for (const auto& [name, table] : tables_) {
        if (table.primary_key() && find_index(primary_index_name(name)) == nullptr) {
            throw StorageError(StorageErrorCode::S010, page_name(table.location.page),
                               "테이블 [" + name + "]의 기본키 인덱스가 없습니다");
        }
    }
}

const TableInfo* Catalog::find_table(const std::string& name) const {
    const auto found = tables_.find(name);
    return found == tables_.end() ? nullptr : &found->second;
}

const IndexInfo* Catalog::find_index(const std::string& name) const {
    const auto found = indexes_.find(name);
    return found == indexes_.end() ? nullptr : &found->second;
}

std::vector<const IndexInfo*> Catalog::indexes_of(const std::string& table) const {
    std::vector<const IndexInfo*> found;
    for (const auto& [name, index] : indexes_) {
        if (index.table == table) {
            found.push_back(&index);
        }
    }
    std::sort(found.begin(), found.end(), [](const IndexInfo* a, const IndexInfo* b) {
        return a->location < b->location;
    });
    return found;
}

void Catalog::add_table(TableInfo table) {
    table.location = rows_.insert(encode_table(table));
    const std::string name = table.name;
    tables_.emplace(name, std::move(table));
}

void Catalog::add_index(IndexInfo index) {
    index.location = rows_.insert(encode_index(index));
    const std::string name = index.name;
    indexes_.emplace(name, std::move(index));
}

void Catalog::remove_table(const std::string& name) {
    const auto found = tables_.find(name);
    rows_.erase(found->second.location);
    tables_.erase(found);
}

void Catalog::remove_index(const std::string& name) {
    const auto found = indexes_.find(name);
    rows_.erase(found->second.location);
    indexes_.erase(found);
}

}  // namespace krql
