#include "executor/executor.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <set>
#include <type_traits>
#include <utility>

#include "executor/access_path.h"
#include "executor/execute_error.h"
#include "storage/btree.h"
#include "storage/slotted_page.h"
#include "storage/storage_error.h"
#include "storage/table.h"

namespace krql {
namespace {

// 글자 하나가 UTF-8로 최대 4바이트이므로 이 길이까지는 키가 항상 들어간다.
constexpr int kMaxIndexedLength = static_cast<int>(kMaxKeySize / 4);

std::string quoted(const std::string& name) {
    return "[" + name + "]";
}

// UTF-8에서 글자의 첫 바이트만 센다. 파서가 올바른 UTF-8만 넘겨준다.
std::size_t count_characters(const std::string& text) {
    return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), [](char c) {
        return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U;
    }));
}

// 이름의 받침에 맞춰 `이`나 `가`를 고른다. 한글로 끝나지 않으면 둘 다 적는다.
std::string subject_particle(const std::string& name) {
    if (name.size() < 3) {
        return "이(가)";
    }
    const auto byte = [&name](std::size_t from_end) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(name[name.size() - from_end]));
    };
    const std::uint32_t code =
        ((byte(3) & 0x0FU) << 12U) | ((byte(2) & 0x3FU) << 6U) | (byte(1) & 0x3FU);
    if ((byte(3) & 0xF0U) != 0xE0U || code < 0xAC00 || code > 0xD7A3) {
        return "이(가)";
    }
    return (code - 0xAC00) % 28 == 0 ? "가" : "이";
}

std::string missing(const std::string& kind, const std::string& name) {
    return kind + " " + quoted(name) + subject_particle(name) + " 없습니다";
}

std::string existing(const std::string& kind, const std::string& name) {
    return kind + " " + quoted(name) + subject_particle(name) + " 이미 있습니다";
}

std::size_t require_column(const TableInfo& table, const std::string& name) {
    const auto column = table.find_column(name);
    if (!column) {
        throw ExecuteError(ExecuteErrorCode::E002,
                           "테이블 " + quoted(table.name) + "에 " + missing("열", name));
    }
    return *column;
}

void check_type(const ColumnDefinition& column, const Value& value) {
    const bool is_int = std::holds_alternative<std::int64_t>(value);
    if (is_int != (column.type == ColumnType::Int)) {
        throw ExecuteError(ExecuteErrorCode::E009,
                           "열 " + quoted(column.name) + "의 자료형은 " +
                               (is_int ? "문자열인데 정수를" : "정수인데 문자열을") +
                               " 썼습니다");
    }
}

// 저장할 값을 검사한다. 조건에 쓰는 값은 열보다 길어도 되므로 check_type만 쓴다.
void check_value(const ColumnDefinition& column, const Value& value) {
    check_type(column, value);
    if (const auto* text = std::get_if<std::string>(&value)) {
        const std::size_t length = count_characters(*text);
        if (length > static_cast<std::size_t>(column.length)) {
            throw ExecuteError(ExecuteErrorCode::E010,
                               "열 " + quoted(column.name) + "의 최대 길이는 " +
                                   std::to_string(column.length) + "자인데 " +
                                   std::to_string(length) + "자를 썼습니다");
        }
    }
}

void check_indexable(const ColumnDefinition& column) {
    if (column.type == ColumnType::String && column.length > kMaxIndexedLength) {
        throw ExecuteError(ExecuteErrorCode::E012,
                           "열 " + quoted(column.name) + "의 최대 길이가 " +
                               std::to_string(kMaxIndexedLength) +
                               "자를 넘어 기본키나 인덱스로 쓸 수 없습니다");
    }
}

[[noreturn]] void throw_repeated_column(const std::string& name) {
    throw ExecuteError(ExecuteErrorCode::E006, "열 " + quoted(name) + "을(를) 두 번 지정했습니다");
}

// 열 이름을 번호로 바꾼 조건
class Filter {
public:
    Filter(const TableInfo& table, const std::optional<Condition>& where) {
        if (!where) {
            return;
        }
        for (const Condition::AndGroup& group : where->or_groups) {
            std::vector<Term>& terms = groups_.emplace_back();
            for (const Comparison& comparison : group) {
                const std::size_t column = require_column(table, comparison.column);
                check_type(table.columns[column], comparison.value);
                terms.push_back({column, &comparison});
            }
        }
    }

    bool matches(const Row& row) const {
        return groups_.empty() ||
               std::any_of(groups_.begin(), groups_.end(), [&row](const std::vector<Term>& terms) {
                   return std::all_of(terms.begin(), terms.end(), [&row](const Term& term) {
                       return holds(row[term.column], *term.comparison);
                   });
               });
    }

private:
    struct Term {
        std::size_t column;
        const Comparison* comparison;  // 문장이 소유한다.
    };

    // 문자열은 std::string의 비교, 곧 부호 없는 바이트 순서로 비교한다.
    static bool holds(const Value& value, const Comparison& comparison) {
        switch (comparison.op) {
            case CompareOp::Equal: return value == comparison.value;
            case CompareOp::NotEqual: return value != comparison.value;
            case CompareOp::Less: return value < comparison.value;
            case CompareOp::LessEqual: return value <= comparison.value;
            case CompareOp::Greater: return value > comparison.value;
            case CompareOp::GreaterEqual: return value >= comparison.value;
        }
        return false;
    }

    std::vector<std::vector<Term>> groups_;
};

KeyType key_type_of(const ColumnDefinition& column) {
    return column.type == ColumnType::Int ? KeyType::Int : KeyType::String;
}

}  // namespace

ExecuteResult Executor::execute(const Statement& statement) {
    ExecuteResult result = std::visit(
        [this](const auto& s) -> ExecuteResult {
            using T = std::decay_t<decltype(s)>;
            if constexpr (std::is_same_v<T, Status> || std::is_same_v<T, Check> ||
                          std::is_same_v<T, Backup>) {
                throw ExecuteError(ExecuteErrorCode::E013, "아직 지원하지 않는 문장입니다");
            } else {
                return run(s);
            }
        },
        statement);
    if (!in_transaction_) {
        engine_->commit();  // 바꾼 것이 없으면 아무것도 쓰지 않는다.
    }
    return result;
}

// ---- 트랜잭션 ----

ExecuteResult Executor::run(const Begin&) {
    if (in_transaction_) {
        throw ExecuteError(ExecuteErrorCode::E015, "이미 트랜잭션을 시작했습니다");
    }
    in_transaction_ = true;
    return std::string("트랜잭션 시작");
}

ExecuteResult Executor::run(const Commit&) {
    require_transaction();
    engine_->commit();
    in_transaction_ = false;
    return std::string("트랜잭션 확정");
}

ExecuteResult Executor::run(const Rollback&) {
    require_transaction();
    cancel_open_transaction();
    return std::string("트랜잭션 취소");
}

void Executor::require_transaction() const {
    if (!in_transaction_) {
        throw ExecuteError(ExecuteErrorCode::E016, "시작한 트랜잭션이 없습니다");
    }
}

bool Executor::cancel_open_transaction() {
    if (!in_transaction_) {
        return false;
    }
    engine_->rollback();
    catalog_ = Catalog(*pool_);  // 되돌린 정의를 다시 읽는다.
    in_transaction_ = false;
    return true;
}

const TableInfo& Executor::require_table(const std::string& name) const {
    const TableInfo* table = catalog_.find_table(name);
    if (table == nullptr) {
        throw ExecuteError(ExecuteErrorCode::E001, missing("테이블", name));
    }
    return *table;
}

// ---- 정의 ----

ExecuteResult Executor::run(const CreateTable& statement) {
    if (catalog_.find_table(statement.table) != nullptr) {
        throw ExecuteError(ExecuteErrorCode::E004, existing("테이블", statement.table));
    }
    std::set<std::string> names;
    bool has_primary_key = false;
    for (const ColumnDefinition& column : statement.columns) {
        if (!names.insert(column.name).second) {
            throw_repeated_column(column.name);
        }
        if (column.primary_key) {
            if (has_primary_key) {
                throw ExecuteError(ExecuteErrorCode::E007, "기본키는 하나만 지정할 수 있습니다");
            }
            has_primary_key = true;
            check_indexable(column);
        }
    }
    TableInfo table{statement.table, 0, statement.columns, {}};
    if (const std::size_t size = encode_table(table).size(); size > kMaxRowSize) {
        throw ExecuteError(ExecuteErrorCode::E014,
                           "테이블 정의가 " + std::to_string(size) + "바이트여서 저장할 수 있는 " +
                               std::to_string(kMaxRowSize) + "바이트를 넘습니다");
    }

    table.directory = Table::create(*pool_);
    const auto primary = table.primary_key();
    catalog_.add_table(table);
    if (primary) {
        const PageId root = BTree::create(*pool_, key_type_of(table.columns[*primary]));
        catalog_.add_index({primary_index_name(table.name), table.name, *primary, root, true, {}});
    }
    return "테이블 " + quoted(statement.table) + " 생성";
}

ExecuteResult Executor::run(const CreateIndex& statement) {
    const TableInfo& table = require_table(statement.table);
    const std::size_t column = require_column(table, statement.column);
    if (catalog_.find_index(statement.index) != nullptr) {
        throw ExecuteError(ExecuteErrorCode::E005, existing("인덱스", statement.index));
    }
    check_indexable(table.columns[column]);

    const PageId root = BTree::create(*pool_, key_type_of(table.columns[column]));
    BTree tree(*pool_, root);
    for_each_match(table, std::nullopt,
                   [&](RowId id, Row& row) { tree.insert(row[column], id); });
    catalog_.add_index({statement.index, table.name, column, root, false, {}});
    return "인덱스 " + quoted(statement.index) + " 생성";
}

ExecuteResult Executor::run(const DropTable& statement) {
    const TableInfo& table = require_table(statement.name);
    for (const IndexInfo* index : catalog_.indexes_of(table.name)) {
        BTree(*pool_, index->root).drop();
        const std::string name = index->name;
        catalog_.remove_index(name);
    }
    Table(*pool_, table.directory).drop();
    catalog_.remove_table(statement.name);
    return "테이블 " + quoted(statement.name) + " 제거";
}

ExecuteResult Executor::run(const DropIndex& statement) {
    const IndexInfo* index = catalog_.find_index(statement.name);
    if (index == nullptr) {
        throw ExecuteError(ExecuteErrorCode::E003, missing("인덱스", statement.name));
    }
    BTree(*pool_, index->root).drop();
    catalog_.remove_index(statement.name);
    return "인덱스 " + quoted(statement.name) + " 제거";
}

// ---- 데이터 ----

ExecuteResult Executor::run(const Insert& statement) {
    const TableInfo& table = require_table(statement.table);
    if (statement.values.size() != table.columns.size()) {
        throw ExecuteError(ExecuteErrorCode::E008,
                           "테이블 " + quoted(table.name) + "의 열은 " +
                               std::to_string(table.columns.size()) + "개인데 값은 " +
                               std::to_string(statement.values.size()) + "개입니다");
    }
    for (std::size_t i = 0; i < table.columns.size(); ++i) {
        check_value(table.columns[i], statement.values[i]);
    }
    if (const auto primary = table.primary_key()) {
        check_unique(table, statement.values[*primary]);
    }

    // 행이 너무 길면 Table::insert가 아무것도 바꾸기 전에 S008을 던진다.
    const RowId id = Table(*pool_, table.directory).insert(encode_row(statement.values));
    for (const IndexInfo* index : catalog_.indexes_of(table.name)) {
        BTree(*pool_, index->root).insert(statement.values[index->column], id);
    }
    return std::string("1행 삽입");
}

ExecuteResult Executor::run(const Select& statement) {
    return select(statement, nullptr);
}

ExecuteResult Executor::run(const Explain& statement) {
    const StorageMetrics before = pool_->metrics();
    const auto start = std::chrono::steady_clock::now();
    Scan scan;
    const QueryResult result = select(statement.query, &scan);
    const std::chrono::duration<double, std::milli> elapsed =
        std::chrono::steady_clock::now() - start;
    const StorageMetrics after = pool_->metrics();

    const std::uint64_t hits = after.hits - before.hits;
    const std::uint64_t misses = after.misses - before.misses;
    char milliseconds[64];
    std::snprintf(milliseconds, sizeof milliseconds, "%.1f", elapsed.count());
    return describe(scan.path, require_table(statement.query.table)) +
           "\n읽은 행: " + std::to_string(scan.rows_read) +
           "\n결과 행: " + std::to_string(result.rows.size()) +
           "\n페이지 요청: " + std::to_string(hits + misses) + " (버퍼 풀 " +
           std::to_string(hits) + ", 파일 " + std::to_string(misses) + ")" +
           "\n시간: " + milliseconds + "ms";
}

QueryResult Executor::select(const Select& statement, Scan* scan) const {
    const TableInfo& table = require_table(statement.table);
    QueryResult result;
    std::vector<std::size_t> columns;
    if (statement.columns) {
        result.columns = *statement.columns;
        for (const std::string& name : *statement.columns) {
            columns.push_back(require_column(table, name));
        }
    } else {
        for (std::size_t i = 0; i < table.columns.size(); ++i) {
            result.columns.push_back(table.columns[i].name);
            columns.push_back(i);
        }
    }
    const Scan done = for_each_match(table, statement.where, [&](RowId, Row& row) {
        Row& out = result.rows.emplace_back();
        out.reserve(columns.size());
        for (const std::size_t column : columns) {
            out.push_back(row[column]);
        }
    });
    if (scan != nullptr) {
        *scan = done;
    }
    return result;
}

ExecuteResult Executor::run(const Update& statement) {
    const TableInfo& table = require_table(statement.table);
    const auto primary = table.primary_key();
    std::vector<std::pair<std::size_t, const Value*>> changes;
    const Value* new_key = nullptr;
    for (const Assignment& assignment : statement.set) {
        const std::size_t column = require_column(table, assignment.column);
        for (const auto& [earlier, value] : changes) {
            if (earlier == column) {
                throw_repeated_column(assignment.column);
            }
        }
        check_value(table.columns[column], assignment.value);
        changes.emplace_back(column, &assignment.value);
        if (column == primary) {
            new_key = &assignment.value;
        }
    }
    const auto apply = [&changes](Row row) {
        for (const auto& [column, value] : changes) {
            row[column] = *value;
        }
        return row;
    };

    // 고치면서 읽으면 옮겨진 행을 다시 만날 수 있으므로 대상을 먼저 모두 모은다.
    std::vector<RowId> targets;
    std::optional<Value> old_key;
    for_each_match(table, statement.where, [&](RowId id, Row& row) {
        check_row_size(encode_row(apply(row)), "행");
        targets.push_back(id);
        if (new_key != nullptr) {
            old_key = row[*primary];
        }
    });
    if (new_key != nullptr && targets.size() > 1) {
        throw ExecuteError(ExecuteErrorCode::E011,
                           "기본키 " + quoted(table.columns[*primary].name) + "을(를) " +
                               std::to_string(targets.size()) + "행에 같은 값으로 수정할 수 없습니다");
    }
    if (new_key != nullptr && targets.size() == 1 && *old_key != *new_key) {
        check_unique(table, *new_key);
    }

    Table rows(*pool_, table.directory);
    const auto indexes = catalog_.indexes_of(table.name);
    for (const RowId id : targets) {
        const Row before = read_row(table, id);
        const Row after = apply(before);
        const RowId moved = rows.update(id, encode_row(after));
        for (const IndexInfo* index : indexes) {
            const Value& old_value = before[index->column];
            const Value& new_value = after[index->column];
            if (moved != id || old_value != new_value) {
                BTree tree(*pool_, index->root);
                tree.erase(old_value, id);
                tree.insert(new_value, moved);
            }
        }
    }
    return std::to_string(targets.size()) + "행 수정";
}

ExecuteResult Executor::run(const Delete& statement) {
    const TableInfo& table = require_table(statement.table);
    std::vector<RowId> targets;
    for_each_match(table, statement.where, [&](RowId id, Row&) { targets.push_back(id); });

    Table rows(*pool_, table.directory);
    const auto indexes = catalog_.indexes_of(table.name);
    for (const RowId id : targets) {
        const Row row = read_row(table, id);
        for (const IndexInfo* index : indexes) {
            BTree(*pool_, index->root).erase(row[index->column], id);
        }
        rows.erase(id);
    }
    return std::to_string(targets.size()) + "행 삭제";
}

Executor::Scan Executor::for_each_match(const TableInfo& table,
                                        const std::optional<Condition>& where,
                                        const std::function<void(RowId, Row&)>& visit) const {
    const Filter filter(table, where);
    Scan scan{choose_access_path(table, catalog_.indexes_of(table.name), where), 0};
    if (scan.path.index != nullptr) {
        auto cursor = BTree(*pool_, scan.path.index->root).search(scan.path.range);
        while (const auto entry = cursor.next()) {
            ++scan.rows_read;
            Row row = read_row(table, entry->rid);
            if (filter.matches(row)) {
                visit(entry->rid, row);
            }
        }
        return scan;
    }
    auto cursor = Table(*pool_, table.directory).scan();
    while (const auto found = cursor.next()) {
        ++scan.rows_read;
        Row row = decode_row(found->bytes, table.columns, page_name(found->id.page));
        if (filter.matches(row)) {
            visit(found->id, row);
        }
    }
    return scan;
}

Row Executor::read_row(const TableInfo& table, RowId id) const {
    const auto bytes = Table(*pool_, table.directory).read(id);
    if (!bytes) {
        throw StorageError(StorageErrorCode::S010, page_name(id.page),
                           "인덱스가 가리키는 행이 없습니다");
    }
    return decode_row(*bytes, table.columns, page_name(id.page));
}

void Executor::check_unique(const TableInfo& table, const Value& key) const {
    const IndexInfo* index = catalog_.find_index(primary_index_name(table.name));
    auto cursor = BTree(*pool_, index->root).search({KeyBound{key, true}, KeyBound{key, true}});
    if (cursor.next()) {
        const auto* text = std::get_if<std::string>(&key);
        throw ExecuteError(ExecuteErrorCode::E011,
                           "기본키 " + quoted(table.columns[index->column].name) + "에 " +
                               (text != nullptr ? "'" + *text + "'"
                                                : std::to_string(std::get<std::int64_t>(key))) +
                               " 값이 이미 있습니다");
    }
}

}  // namespace krql
