#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "parser/ast.h"
#include "storage/buffer_pool.h"
#include "storage/page.h"
#include "storage/row_id.h"
#include "storage/table.h"

namespace krql {

struct TableInfo {
    std::string name;
    PageId directory = 0;  // 첫 목록 페이지
    std::vector<ColumnDefinition> columns;
    RowId location;  // 카탈로그에서 이 정의가 있는 곳

    std::optional<std::size_t> find_column(const std::string& column) const;
    std::optional<std::size_t> primary_key() const;
};

struct IndexInfo {
    std::string name;
    std::string table;
    std::size_t column = 0;  // 0부터 센 열 번호
    PageId root = 0;
    bool primary = false;
    RowId location;
};

// 정의 한 개의 저장 형식. location은 저장하지 않는다.
std::vector<std::uint8_t> encode_table(const TableInfo& table);
std::vector<std::uint8_t> encode_index(const IndexInfo& index);

// 저장된 정의 한 개를 읽는다. 내용이 잘못되면 S010을 던진다.
std::variant<TableInfo, IndexInfo> decode_definition(RowId location,
                                                     std::span<const std::uint8_t> bytes);

// 기본키 인덱스에 자동으로 붙이는 이름
std::string primary_index_name(const std::string& table);

// 테이블과 인덱스의 정의. 시작할 때 모두 읽어 메모리에 두고, 바꿀 때 저장된 것도 함께 바꾼다.
// 이름 중복 같은 규칙은 부르는 쪽이 확인한다. BufferPool보다 오래 쓰면 안 된다.
class Catalog {
public:
    // 새 데이터베이스에 빈 카탈로그를 만들고 파일 헤더에 적는다.
    static void create(BufferPool& pool);

    // 저장된 정의를 읽는다. 카탈로그가 없거나 내용이 잘못되면 S010을 던진다.
    explicit Catalog(BufferPool& pool);

    // 없으면 nullptr. 정의를 추가하거나 제거하기 전까지만 유효하다.
    const TableInfo* find_table(const std::string& name) const;
    const IndexInfo* find_index(const std::string& name) const;

    // 테이블의 인덱스를 카탈로그에 놓인 순서로 돌려준다.
    std::vector<const IndexInfo*> indexes_of(const std::string& table) const;

    const std::map<std::string, TableInfo>& tables() const { return tables_; }

    void add_table(TableInfo table);
    void add_index(IndexInfo index);
    void remove_table(const std::string& name);
    void remove_index(const std::string& name);

private:
    void load(RowId location, std::span<const std::uint8_t> bytes);
    void check_indexes() const;

    Table rows_;
    std::map<std::string, TableInfo> tables_;
    std::map<std::string, IndexInfo> indexes_;
};

}  // namespace krql
