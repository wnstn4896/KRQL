#include "executor/catalog.h"

#include <gtest/gtest.h>

#include <fstream>
#include <functional>
#include <sstream>

#include "executor/executor_test_util.h"
#include "executor/row_codec.h"

namespace krql {
namespace {

using Bytes = std::vector<std::uint8_t>;

// tests/data/row_examples.txt의 ```이름 블록에서 한 줄을 한 행으로 읽는다.
std::vector<Bytes> example_rows(const std::string& block) {
    std::ifstream file(KRQL_ROW_EXAMPLES);
    std::vector<Bytes> rows;
    std::string line;
    bool inside = false;
    while (std::getline(file, line)) {
        if (line.starts_with("```")) {
            inside = line == "```" + block;
        } else if (inside) {
            std::istringstream hex(line);
            Bytes row;
            for (std::string byte; hex >> byte;) {
                row.push_back(static_cast<std::uint8_t>(std::stoul(byte, nullptr, 16)));
            }
            rows.push_back(row);
        }
    }
    return rows;
}

const std::vector<ColumnDefinition> kStudentColumns{{"학번", ColumnType::Int, 0, true},
                                                    {"이름", ColumnType::String, 20, false}};

TEST(RowCodec, MatchesSpecExample) {
    const auto examples = example_rows("row-example");
    ASSERT_EQ(examples.size(), 1U);
    const Row row{std::int64_t{20230001}, "김하늘"};
    EXPECT_EQ(encode_row(row), examples[0]);
    EXPECT_EQ(decode_row(examples[0], kStudentColumns, "행"), row);
}

TEST(RowCodec, KeepsExtremeValues) {
    for (const Row& row : {Row{INT64_MIN, ""}, Row{INT64_MAX, "a"}, Row{std::int64_t{-1}, "가"}}) {
        EXPECT_EQ(decode_row(encode_row(row), kStudentColumns, "행"), row);
    }
}

TEST(RowCodec, WrongLengthIsS010) {
    Bytes bytes = encode_row({std::int64_t{1}, "가"});
    bytes.push_back(0);
    expect_storage_error(StorageErrorCode::S010, [&] { decode_row(bytes, kStudentColumns, "행"); });
    for (std::size_t size = 0; size + 1 < bytes.size(); ++size) {
        expect_storage_error(StorageErrorCode::S010, [&] {
            decode_row(std::span(bytes).first(size), kStudentColumns, "행");
        });
    }
}

TEST(CatalogFormat, MatchesSpecExample) {
    const auto examples = example_rows("catalog-example");
    ASSERT_EQ(examples.size(), 2U);
    EXPECT_EQ(encode_table({"학생", 3, kStudentColumns, {}}), examples[0]);
    EXPECT_EQ(encode_index({primary_index_name("학생"), "학생", 0, 4, true, {}}), examples[1]);
}

TEST(Catalog, MissingCatalogIsS010) {
    const auto pool = open_pool(new_disk(), 8);
    expect_storage_error(StorageErrorCode::S010, [&] { Catalog catalog(*pool); });
}

TEST(Catalog, RestoresDefinitionsAfterReopen) {
    Database db;
    db.run("테이블 [학생]을 생성 ([학번] 정수 기본키, [이름] 문자열(20));");
    db.run("[학생]의 [이름]에 인덱스 [이름_색인]을 생성;");
    db.run("테이블 [기록]을 생성 ([내용] 문자열(1000));");
    db.reopen();

    const Catalog& catalog = db.executor().catalog();
    ASSERT_EQ(catalog.tables().size(), 2U);
    const TableInfo* table = catalog.find_table("학생");
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->columns.size(), 2U);
    EXPECT_EQ(table->primary_key(), 0U);
    EXPECT_EQ(table->columns[1].name, "이름");
    EXPECT_EQ(table->columns[1].type, ColumnType::String);
    EXPECT_EQ(table->columns[1].length, 20);
    EXPECT_EQ(catalog.find_table("기록")->primary_key(), std::nullopt);
    ASSERT_EQ(catalog.indexes_of("학생").size(), 2U);
    EXPECT_TRUE(catalog.indexes_of("학생")[0]->primary);
    EXPECT_EQ(catalog.indexes_of("학생")[1]->name, "이름_색인");
    EXPECT_EQ(catalog.indexes_of("학생")[1]->column, 1U);
}

TEST(Catalog, RemovedDefinitionsStayRemovedAfterReopen) {
    Database db;
    db.run("테이블 [가]를 생성 ([번호] 정수 기본키, [값] 정수);");
    db.run("테이블 [나]를 생성 ([번호] 정수 기본키);");
    db.run("[가]의 [값]에 인덱스 [값_색인]을 생성;");
    db.run("인덱스 [값_색인]을 제거;");
    db.run("테이블 [나]를 제거;");
    db.reopen();
    db.check_consistency();
    const Catalog& catalog = db.executor().catalog();
    EXPECT_EQ(catalog.tables().size(), 1U);
    EXPECT_EQ(catalog.find_index("값_색인"), nullptr);
    EXPECT_EQ(catalog.find_index("나.기본키"), nullptr);
    EXPECT_NE(catalog.find_index("가.기본키"), nullptr);
}

TEST(Catalog, RejectsBrokenDefinitions) {
    const Bytes table = encode_table({"표", 1, kStudentColumns, {}});
    const Bytes index = encode_index({"표.기본키", "표", 0, 1, true, {}});
    const auto changed = [](Bytes bytes, std::size_t offset, std::uint8_t value) {
        bytes.at(offset) = value;
        return bytes;
    };
    const auto load = [](const std::vector<Bytes>& definitions) {
        const auto pool = open_pool(new_disk(), 8);
        Catalog::create(*pool);
        Table rows(*pool, header_catalog_root(pool->fetch(0).page()));
        for (const Bytes& bytes : definitions) {
            rows.insert(bytes);
        }
        Catalog catalog(*pool);
    };
    EXPECT_NO_THROW(load({table, index}));
    const std::vector<std::vector<Bytes>> broken{
        {changed(table, 0, 3), index},                 // 없는 종류
        {changed(table, table.size() - 4, 9), index},  // 없는 자료형
        {changed(table, table.size() - 1, 2), index},  // 0이나 1이 아닌 표시
        {table, table, index},                         // 같은 이름
        {table},                                       // 기본키 인덱스가 없음
        {index},                                       // 테이블이 없음
        {table, encode_index({"표.기본키", "표", 2, 1, true, {}})},  // 열이 없음
    };
    for (const auto& definitions : broken) {
        expect_storage_error(StorageErrorCode::S010, [&] { load(definitions); });
    }
}

}  // namespace
}  // namespace krql
