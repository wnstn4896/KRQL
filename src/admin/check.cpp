#include "admin/check.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>
#include <utility>
#include <variant>

#include "admin/format.h"
#include "executor/catalog.h"
#include "executor/row_codec.h"
#include "storage/btree.h"
#include "storage/directory_page.h"
#include "storage/node_page.h"
#include "storage/slotted_page.h"

namespace krql {
namespace {

// 테이블을 따라가며 알아낸 것
struct TableWalk {
    std::set<PageId> readable;    // 읽은 행 페이지
    std::set<PageId> unreadable;  // 테이블에 속하지만 읽지 못한 행 페이지
    std::set<RowId> undecodable;  // 해석하지 못한 행
    bool complete = true;         // 행 페이지를 모두 알아냈다.

    // 인덱스 항목이 가리키는 행이 없다고 말할 수 있는지. 읽지 못한 행이면 알 수 없다.
    bool can_judge(RowId rid) const {
        if (readable.contains(rid.page)) {
            return !undecodable.contains(rid);
        }
        return complete && !unreadable.contains(rid.page);
    }
};

// 인덱스를 왼쪽부터 내려가며 알아낸 것
struct IndexWalk {
    std::optional<KeyType> key_type;  // 루트의 키 종류
    std::vector<IndexEntry> entries;
    std::optional<PageId> last_leaf;  // 바로 앞 리프. 읽지 못했으면 없다.
    PageId next_leaf = kNoPage;       // last_leaf가 가리킨 다음 리프
};

class Checker {
public:
    Checker(File& file, std::optional<Lsn> wal_end, CheckReport report)
        : file_(&file), wal_end_(wal_end), report_(std::move(report)) {}

    CheckReport run() {
        const auto start = std::chrono::steady_clock::now();
        if (check_pages()) {
            check_contents();
        }
        report_.milliseconds = std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
        return std::move(report_);
    }

private:
    using Owner = std::string;
    using PagePtr = std::unique_ptr<Page>;

    void page_problem(PageId id, const std::string& message) {
        report_.add_problem(page_name(id) + ": " + message);
    }

    // ---- 페이지 ----

    // 올바르지 않으면 문제를 적고 nullptr를 돌려준다.
    PagePtr read_page(PageId id) {
        auto page = std::make_unique<Page>();
        try {
            if (read_up_to(*file_, *page, static_cast<off_t>(id) * static_cast<off_t>(kPageSize),
                           page_name(id)) < kPageSize) {
                throw StorageError(StorageErrorCode::S005, page_name(id),
                                   "파일이 이 페이지 앞에서 끝납니다");
            }
            verify_page(*page, id);
        } catch (const StorageError& error) {
            if (error.code() == StorageErrorCode::S006) {
                throw;
            }
            report_.add_problem(problem_text(error));
            bad_.insert(id);
            return nullptr;
        }
        return page;
    }

    // 모든 페이지를 하나씩 검사한다. 파일 헤더를 믿을 수 없으면 false를 돌려준다.
    bool check_pages() {
        const auto size = static_cast<std::uint64_t>(file_size(*file_, "데이터 파일"));
        file_pages_ = static_cast<std::uint32_t>(size / kPageSize);
        const PagePtr header = read_page(kHeaderPageId);
        if (header) {
            page_count_ = header_page_count(*header);
            free_head_ = header_free_head(*header);
            free_count_ = header_free_count(*header);
            catalog_root_ = header_catalog_root(*header);
            check_lsn(kHeaderPageId, *header);
            if (page_count_ > file_pages_) {
                report_.add_problem("데이터 파일: 파일이 잘렸습니다 (페이지 " +
                                    std::to_string(page_count_) + "개가 필요하지만 " +
                                    std::to_string(size) + "바이트입니다)");
            }
            file_pages_ = std::min(file_pages_, page_count_);
        } else {
            page_count_ = file_pages_;
        }
        report_.pages = page_count_;
        for (PageId id = 1; id < file_pages_; ++id) {
            if (const PagePtr page = read_page(id)) {
                check_lsn(id, *page);
            }
        }
        return header != nullptr;
    }

    void check_lsn(PageId id, const Page& page) {
        if (wal_end_ && page_lsn(page) > *wal_end_) {
            page_problem(id, "WAL보다 나중의 변경이 들어 있습니다 (페이지 LSN " +
                                 std::to_string(page_lsn(page)) + ", WAL의 끝 " +
                                 std::to_string(*wal_end_) + ")");
        }
    }

    // 이미 문제를 적은 페이지는 nullptr를 돌려준다.
    PagePtr load(PageId id) {
        return id < file_pages_ && !bad_.contains(id) ? read_page(id) : nullptr;
    }

    PagePtr load(PageId id, PageType type, const std::string& message) {
        PagePtr page = load(id);
        if (page && page_type(*page) != type) {
            page_problem(id, message);
            return nullptr;
        }
        return page;
    }

    // from이 가리키는 id가 owner의 것이라고 적는다. 따라가면 안 되는 페이지면 false를 돌려준다.
    bool claim(PageId id, const Owner& owner, PageId from) {
        if (id >= page_count_) {
            page_problem(from, "없는 페이지를 가리킵니다 (" + std::to_string(id) + "번, 전체 " +
                                   std::to_string(page_count_) + "개)");
            all_followed_ = false;
            return false;
        }
        const auto [found, added] = owners_.emplace(id, owner);
        if (!added) {
            page_problem(id, "두 곳에 속해 있습니다 (" + found->second + ", " + owner + ")");
            all_followed_ = false;
        }
        return added;
    }

    // ---- 카탈로그, 테이블, 인덱스 ----

    void check_contents() {
        owners_.emplace(kHeaderPageId, "파일 헤더");
        if (catalog_root_ == kNoPage) {
            page_problem(kHeaderPageId, "카탈로그가 없습니다");
            all_followed_ = false;
        } else {
            read_catalog();
        }
        for (const auto& [name, table] : tables_) {
            check_table(table);
        }
        for (const auto& [name, index] : indexes_) {
            if (!tables_.contains(index.table)) {
                if (catalog_complete_) {
                    index_problem(index, "테이블 [" + index.table + "]의 정의가 없습니다");
                }
                walk_index(index);
            }
        }
        check_free_list();
        report_.tables = tables_.size();
        report_.indexes = indexes_.size();
        report_.ownership_checked = all_followed_;
        for (PageId id = 1; all_followed_ && id < file_pages_; ++id) {
            if (!owners_.contains(id)) {
                page_problem(id, "어디에도 속하지 않습니다");
            }
        }
    }

    // visit(RowId, RowBytes)로 읽을 수 있는 모든 행을 넘긴다.
    template <typename Visit>
    TableWalk walk_table(PageId root, const Owner& owner, PageId from, Visit visit) {
        TableWalk walk;
        for (PageId id = root; id != kNoPage;) {
            const PagePtr directory =
                claim(id, owner, from) ? load(id, PageType::Directory, "목록 페이지가 아닙니다")
                                       : nullptr;
            if (!directory) {
                walk.complete = false;
                all_followed_ = false;
                break;
            }
            for (std::size_t i = 0; i < directory_count(*directory); ++i) {
                const DirectoryEntry entry = directory_entry(*directory, i);
                if (!claim(entry.page, owner, id)) {
                    walk.complete = false;
                    continue;
                }
                const PagePtr rows =
                    load(entry.page, PageType::Slotted, "행을 담는 페이지가 아닙니다");
                if (!rows) {
                    walk.unreadable.insert(entry.page);
                    continue;
                }
                walk.readable.insert(entry.page);
                const SlottedPageView view(*rows);
                if (entry.free_bytes != view.free_bytes()) {
                    page_problem(entry.page, "목록에는 남은 공간이 " +
                                                 std::to_string(entry.free_bytes) +
                                                 "바이트로 적혀 있지만 실제로는 " +
                                                 std::to_string(view.free_bytes()) +
                                                 "바이트입니다");
                }
                for (std::size_t slot = 0; slot < view.slot_count(); ++slot) {
                    const RowId rid{entry.page, static_cast<SlotId>(slot)};
                    if (const auto row = view.read(rid.slot)) {
                        visit(rid, *row);
                    }
                }
            }
            from = id;
            id = directory_next(*directory);
        }
        return walk;
    }

    void read_catalog() {
        const TableWalk walk = walk_table(
            catalog_root_, "카탈로그", kHeaderPageId, [this](RowId rid, RowBytes bytes) {
                try {
                    add_definition(rid, decode_definition(rid, bytes));
                } catch (const StorageError& error) {
                    report_.add_problem(problem_text(error));
                    catalog_complete_ = false;
                }
            });
        catalog_complete_ = catalog_complete_ && walk.complete && walk.unreadable.empty();
        // 잃어버린 정의가 있으면 거기에 속한 페이지를 알 수 없다.
        all_followed_ = all_followed_ && catalog_complete_;
    }

    void add_definition(RowId rid, std::variant<TableInfo, IndexInfo> definition) {
        const bool added = std::visit(
            [this](auto& info) {
                const std::string name = info.name;
                if constexpr (std::is_same_v<std::decay_t<decltype(info)>, TableInfo>) {
                    return tables_.emplace(name, std::move(info)).second;
                } else {
                    return indexes_.emplace(name, std::move(info)).second;
                }
            },
            definition);
        if (!added) {
            throw StorageError(StorageErrorCode::S010, page_name(rid.page),
                               "카탈로그에 같은 이름의 정의가 두 개 있습니다");
        }
    }

    void index_problem(const IndexInfo& index, const std::string& message) {
        report_.add_problem("인덱스 [" + index.name + "]: " + message);
    }

    void check_table(const TableInfo& table) {
        std::vector<const IndexInfo*> indexes;
        for (const auto& [name, index] : indexes_) {
            if (index.table != table.name) {
                continue;
            }
            if (index.column < table.columns.size()) {
                indexes.push_back(&index);
            } else {
                index_problem(index, "테이블 [" + table.name + "]에 없는 열을 가리킵니다");
                walk_index(index);
            }
        }
        if (table.primary_key() && catalog_complete_ &&
            !indexes_.contains(primary_index_name(table.name))) {
            report_.add_problem("테이블 [" + table.name + "]: 기본키 인덱스가 없습니다");
        }

        std::vector<std::vector<IndexEntry>> expected(indexes.size());
        std::set<RowId> undecodable;
        TableWalk walk = walk_table(
            table.directory, "테이블 [" + table.name + "]", table.location.page,
            [&](RowId rid, RowBytes bytes) {
                try {
                    const Row row = decode(table, rid, bytes);
                    for (std::size_t i = 0; i < indexes.size(); ++i) {
                        expected[i].push_back({row[indexes[i]->column], rid});
                    }
                    ++report_.rows;
                } catch (const StorageError& error) {
                    report_.add_problem("테이블 [" + table.name + "]: " + problem_text(error));
                    undecodable.insert(rid);
                }
            });
        walk.undecodable = std::move(undecodable);
        for (std::size_t i = 0; i < indexes.size(); ++i) {
            check_index(*indexes[i], table, walk, std::move(expected[i]));
        }
    }

    static Row decode(const TableInfo& table, RowId rid, RowBytes bytes) {
        const std::string target =
            page_name(rid.page) + " 슬롯 " + std::to_string(rid.slot) + "의 행";
        Row row = decode_row(bytes, table.columns, target);
        for (std::size_t i = 0; i < row.size(); ++i) {
            const auto* text = std::get_if<std::string>(&row[i]);
            if (text != nullptr &&
                count_characters(*text) > static_cast<std::size_t>(table.columns[i].length)) {
                throw StorageError(StorageErrorCode::S010, target,
                                   "열 [" + table.columns[i].name + "]의 값이 정의보다 깁니다");
            }
        }
        return row;
    }

    void check_index(const IndexInfo& index, const TableInfo& table, const TableWalk& rows,
                     std::vector<IndexEntry> expected) {
        std::sort(expected.begin(), expected.end());
        if (index.primary) {
            std::size_t repeated = 0;
            for (std::size_t i = 1; i < expected.size(); ++i) {
                repeated += expected[i].key == expected[i - 1].key ? 1U : 0U;
            }
            if (repeated > 0) {
                report_.add_problem("테이블 [" + table.name + "]: 기본키가 앞의 행과 같은 행이 " +
                                    std::to_string(repeated) + "개 있습니다");
            }
        }

        IndexWalk walk = walk_index(index);
        const bool is_int = table.columns[index.column].type == ColumnType::Int;
        if (walk.key_type && (*walk.key_type == KeyType::Int) != is_int) {
            index_problem(index, "키의 종류가 열 [" + table.columns[index.column].name +
                                     "]의 자료형과 다릅니다");
            return;
        }
        std::sort(walk.entries.begin(), walk.entries.end());
        std::vector<IndexEntry> missing;
        std::set_difference(expected.begin(), expected.end(), walk.entries.begin(),
                            walk.entries.end(), std::back_inserter(missing));
        if (!missing.empty()) {
            index_problem(index, "테이블 [" + table.name + "]의 행 " +
                                     std::to_string(missing.size()) + "개가 없습니다");
        }
        std::vector<IndexEntry> extra;
        std::set_difference(walk.entries.begin(), walk.entries.end(), expected.begin(),
                            expected.end(), std::back_inserter(extra));
        std::erase_if(extra, [&rows](const IndexEntry& e) { return !rows.can_judge(e.rid); });
        if (!extra.empty()) {
            index_problem(index, "테이블 [" + table.name + "]의 행과 맞지 않는 항목이 " +
                                     std::to_string(extra.size()) + "개 있습니다");
        }
    }

    IndexWalk walk_index(const IndexInfo& index) {
        IndexWalk walk;
        visit_node(walk, "인덱스 [" + index.name + "]", index.root, index.location.page,
                   std::nullopt, std::nullopt, std::nullopt);
        if (walk.last_leaf && walk.next_leaf != kNoPage) {
            page_problem(*walk.last_leaf, "마지막 리프 뒤에 연결이 남아 있습니다");
        }
        return walk;
    }

    // 높이와 종류가 맞는 노드만 돌려준다. 높이는 내려갈 때마다 줄어드므로 재귀는 반드시 끝난다.
    PagePtr load_node(IndexWalk& walk, PageId id, std::optional<int> level) {
        PagePtr page = load(id);
        if (!page) {
            return nullptr;
        }
        if (page_type(*page) != PageType::Leaf && page_type(*page) != PageType::Internal) {
            page_problem(id, "B+Tree 노드가 아닙니다");
            return nullptr;
        }
        const NodeView node(*page);
        if (level && node.level() != *level) {
            page_problem(id, "노드의 높이가 부모와 맞지 않습니다");
            return nullptr;
        }
        if (!walk.key_type) {
            walk.key_type = node.key_type();
        } else if (*walk.key_type != node.key_type()) {
            page_problem(id, "노드의 키 종류가 트리와 다릅니다");
            return nullptr;
        }
        return page;
    }

    // level은 있어야 할 높이로, 루트에서는 알 수 없다. 항목은 low 이상, high 미만이어야 한다.
    void visit_node(IndexWalk& walk, const Owner& owner, PageId id, PageId from,
                    std::optional<int> level, const std::optional<IndexEntry>& low,
                    const std::optional<IndexEntry>& high) {
        if (!claim(id, owner, from)) {
            walk.last_leaf.reset();
            return;
        }
        if (level == 0 && walk.last_leaf && walk.next_leaf != id) {
            page_problem(id, "앞 리프(" + page_name(*walk.last_leaf) + ")와 연결되어 있지 않습니다");
        }
        PagePtr page = load_node(walk, id, level);
        if (!page) {
            walk.last_leaf.reset();
            if (level != 0) {
                all_followed_ = false;  // 아래에 어떤 노드가 있는지 알 수 없다.
            }
            return;
        }
        const NodeView node(*page);
        const std::size_t count = node.count();
        if (count > 0 && ((low && node.compare(0, low->key, low->rid) < 0) ||
                          (high && node.compare(count - 1, high->key, high->rid) >= 0))) {
            page_problem(id, "부모가 정한 범위를 벗어난 항목이 있습니다");
        }
        std::vector<IndexEntry> entries;
        for (std::size_t i = 0; i < count; ++i) {
            entries.push_back({node.key(i), node.rid(i)});
        }
        if (node.is_leaf()) {
            walk.last_leaf = id;
            walk.next_leaf = node.link();
            std::move(entries.begin(), entries.end(), std::back_inserter(walk.entries));
            return;
        }
        std::vector<PageId> children;
        for (std::size_t i = 0; i <= count; ++i) {
            children.push_back(node.child(i));
        }
        const int child_level = node.level() - 1;
        page.reset();  // 내려가는 동안 페이지를 쌓아 두지 않는다. node도 더 쓰지 않는다.
        for (std::size_t i = 0; i <= count; ++i) {
            visit_node(walk, owner, children[i], id, child_level,
                       i == 0 ? low : std::optional(entries[i - 1]),
                       i == count ? high : std::optional(entries[i]));
        }
    }

    void check_free_list() {
        std::uint32_t count = 0;
        PageId from = kHeaderPageId;
        for (PageId id = free_head_; id != kNoPage; ++count) {
            const PagePtr page =
                claim(id, "빈 페이지", from)
                    ? load(id, PageType::Free, "빈 페이지 목록에 있지만 빈 페이지가 아닙니다")
                    : nullptr;
            if (!page) {
                all_followed_ = false;
                return;
            }
            from = id;
            id = free_page_next(*page);
        }
        if (count != free_count_) {
            page_problem(kHeaderPageId, "빈 페이지가 " + std::to_string(free_count_) +
                                            "개로 적혀 있지만 실제로는 " + std::to_string(count) +
                                            "개입니다");
        }
    }

    File* file_;
    std::optional<Lsn> wal_end_;
    CheckReport report_;

    std::uint32_t file_pages_ = 0;  // 파일에 온전히 들어 있는 페이지
    std::uint32_t page_count_ = 0;  // 이하 네 항목은 파일 헤더의 값
    PageId free_head_ = kNoPage;
    std::uint32_t free_count_ = 0;
    PageId catalog_root_ = kNoPage;

    std::set<PageId> bad_;  // 문제를 이미 적은, 읽을 수 없는 페이지
    std::map<std::string, TableInfo> tables_;
    std::map<std::string, IndexInfo> indexes_;
    bool catalog_complete_ = true;
    std::unordered_map<PageId, Owner> owners_;
    bool all_followed_ = true;  // 모든 테이블, 인덱스, 빈 페이지 목록을 끝까지 따라갔다.
};

}  // namespace

void CheckReport::add_problem(std::string problem) {
    ++problem_count;
    if (problems.size() < kMaxListed) {
        problems.push_back(std::move(problem));
    }
}

std::string problem_text(const StorageError& error) {
    const std::string text = error.what();
    return text.substr(text.find(' ') + 1);
}

CheckReport check_database(File& file, std::optional<Lsn> wal_end, CheckReport report) {
    return Checker(file, wal_end, std::move(report)).run();
}

std::string summarize(const CheckReport& report) {
    return std::to_string(report.pages) + "페이지, 테이블 " + std::to_string(report.tables) +
           "개, 인덱스 " + std::to_string(report.indexes) + "개, 행 " +
           std::to_string(report.rows) + "개 (" + one_decimal(report.milliseconds) + "ms)";
}

std::string describe(const CheckReport& report) {
    std::string text = "점검: " + summarize(report) + "\n";
    for (const std::string& problem : report.problems) {
        text += problem + "\n";
    }
    if (report.problem_count > report.problems.size()) {
        text += "그 밖의 문제 " + std::to_string(report.problem_count - report.problems.size()) +
                "개\n";
    }
    if (!report.ownership_checked) {
        text += "페이지의 소속은 검사하지 못했습니다\n";
    }
    return text + (report.ok() ? "문제 없음" : "문제 " + std::to_string(report.problem_count) + "개");
}

}  // namespace krql
