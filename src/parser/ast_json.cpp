#include "parser/ast_json.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace krql {
namespace {

// 문장 종류마다 write()를 하나씩 두고, std::visit이 맞는 것을 골라 부른다.
class JsonWriter {
public:
    void write(const CreateTable& s) {
        begin("create_table");
        field("table", s.table);
        key("columns");
        write_list(s.columns);
        end();
    }
    void write(const CreateIndex& s) {
        begin("create_index");
        field("table", s.table);
        field("column", s.column);
        field("index", s.index);
        end();
    }
    void write(const DropTable& s) { write_named("drop_table", s.name); }
    void write(const DropIndex& s) { write_named("drop_index", s.name); }
    void write(const Insert& s) {
        begin("insert");
        field("table", s.table);
        key("values");
        write_list(s.values);
        end();
    }
    void write(const Select& s) {
        begin("select");
        field("table", s.table);
        key("columns");
        if (s.columns) {
            write_list(*s.columns);
        } else {
            write("*");
        }
        write_where(s.where);
        end();
    }
    void write(const Update& s) {
        begin("update");
        field("table", s.table);
        write_where(s.where);
        key("set");
        write_list(s.set);
        end();
    }
    void write(const Delete& s) {
        begin("delete");
        field("table", s.table);
        write_where(s.where);
        end();
    }
    void write(const Explain& s) {
        begin("explain");
        key("query");
        write(s.query);
        end();
    }
    void write(const Begin&) { write_plain("begin"); }
    void write(const Commit&) { write_plain("commit"); }
    void write(const Rollback&) { write_plain("rollback"); }
    void write(const Status&) { write_plain("status"); }
    void write(const Check&) { write_plain("check"); }
    void write(const Backup& s) { write_named("backup", s.name); }

    std::string take() { return std::move(out_); }

private:
    void begin(std::string_view kind) {
        out_ += "{\"kind\":";
        write(kind);
    }
    void end() { out_ += '}'; }
    void key(std::string_view name) {
        out_ += ',';
        write(name);
        out_ += ':';
    }
    void field(std::string_view name, std::string_view value) {
        key(name);
        write(value);
    }
    void write_plain(std::string_view kind) {
        begin(kind);
        end();
    }
    void write_named(std::string_view kind, std::string_view name) {
        begin(kind);
        field("name", name);
        end();
    }

    void write(std::string_view text) {
        out_ += '"';
        for (const char c : text) {
            if (c == '"' || c == '\\') {
                out_ += '\\';
                out_ += c;
            } else if (c == '\t') {
                out_ += "\\t";
            } else if (static_cast<unsigned char>(c) < 0x20) {
                // 토큰화가 막지만, AST를 직접 만들어도 항상 올바른 JSON이 되게 한다.
                std::array<char, 8> buffer{};
                std::snprintf(buffer.data(), buffer.size(), "\\u%04x",
                              static_cast<unsigned>(static_cast<unsigned char>(c)));
                out_ += buffer.data();
            } else {
                out_ += c;
            }
        }
        out_ += '"';
    }
    // 이 두 개가 없으면 문자열이 다른 write()로 잘못 연결될 수 있다.
    void write(const char* text) { write(std::string_view(text)); }
    void write(const std::string& text) { write(std::string_view(text)); }

    void write(const Value& value) {
        if (const auto* integer = std::get_if<std::int64_t>(&value)) {
            out_ += std::to_string(*integer);
        } else {
            write(std::get<std::string>(value));
        }
    }

    void write(const ColumnDefinition& column) {
        out_ += "{\"name\":";
        write(column.name);
        if (column.type == ColumnType::String) {
            field("type", "string");
            key("length");
            out_ += std::to_string(column.length);
        } else {
            field("type", "int");
        }
        key("primary_key");
        out_ += column.primary_key ? "true" : "false";
        out_ += '}';
    }

    void write(const Assignment& assignment) {
        out_ += "{\"column\":";
        write(assignment.column);
        key("value");
        write(assignment.value);
        out_ += '}';
    }

    void write(const Comparison& comparison) {
        out_ += "{\"op\":";
        write(op_text(comparison.op));
        field("column", comparison.column);
        key("value");
        write(comparison.value);
        out_ += '}';
    }

    static std::string_view op_text(CompareOp op) {
        switch (op) {
            case CompareOp::Equal: return "=";
            case CompareOp::NotEqual: return "!=";
            case CompareOp::Less: return "<";
            case CompareOp::LessEqual: return "<=";
            case CompareOp::Greater: return ">";
            case CompareOp::GreaterEqual: return ">=";
        }
        return "";
    }

    void write(const Condition::AndGroup& group) { write_left_nested("and", group); }

    // 목록 a, b, c를 왼쪽부터 묶어 {op, left: {op, left: a, right: b}, right: c}로 쓴다.
    // 여는 부분을 먼저 모두 쓰면 재귀 없이 만들 수 있다.
    template <typename T>
    void write_left_nested(std::string_view op, const std::vector<T>& items) {
        for (std::size_t i = 1; i < items.size(); ++i) {
            out_ += "{\"op\":";
            write(op);
            out_ += ",\"left\":";
        }
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i > 0) {
                key("right");
            }
            write(items[i]);
            if (i > 0) {
                out_ += '}';
            }
        }
    }

    void write_where(const std::optional<Condition>& where) {
        key("where");
        if (where) {
            write_left_nested("or", where->or_groups);
        } else {
            out_ += "null";
        }
    }

    template <typename T>
    void write_list(const std::vector<T>& items) {
        out_ += '[';
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i > 0) {
                out_ += ',';
            }
            write(items[i]);
        }
        out_ += ']';
    }

    std::string out_;
};

}  // namespace

std::string to_json(const Statement& statement) {
    JsonWriter writer;
    std::visit([&writer](const auto& s) { writer.write(s); }, statement);
    return writer.take();
}

}  // namespace krql
