#include "statement.h"

#include <set>

#include "error.h"
#include "expression.h"

namespace {

TableInfo& lookup(Database& db, const std::string& name) {
    TableInfo* table = db.catalog().find_table(name);
    if (!table) {
        throw DbError("No such table: " + name);
    }
    return *table;
}

void require_writable(const TableInfo& table) {
    if (table.is_system) {
        throw DbError("Table " + table.name + " is read-only");
    }
}

void check_predicate(const Expr* where, const Schema& schema) {
    if (where && check_expression(*where, &schema) != ColumnType::Bool) {
        throw DbError("WHERE condition must be a bool");
    }
}

bool matches(const Expr* where, const Schema& schema, const Tuple& row) {
    return !where || std::get<bool>(evaluate(*where, &schema, &row));
}

// One overload per statement kind; std::visit picks the right one.
struct Executor {
    Database& db;

    ExecResult operator()(const CreateTableStmt& stmt) {
        db.catalog().create_table(stmt.table, stmt.schema);
        return {};
    }

    ExecResult operator()(const InsertStmt& stmt) {
        TableInfo& table = lookup(db, stmt.table);
        require_writable(table);
        const Schema& schema = table.schema;
        const std::size_t n = schema.columns.size();

        // Map "position in VALUES (...)" -> "column index in the table".
        std::vector<std::size_t> target(n);
        if (stmt.columns.empty()) {
            for (std::size_t i = 0; i < n; ++i) target[i] = i;
        } else {
            if (stmt.columns.size() != n) {
                throw DbError("Every column needs a value (no NULL or defaults yet): table " +
                              table.name + " has " + std::to_string(n) + " columns");
            }
            std::set<std::size_t> seen;
            for (std::size_t i = 0; i < n; ++i) {
                auto index = schema.find(stmt.columns[i]);
                if (!index) throw DbError("No column " + stmt.columns[i] + " in " + table.name);
                if (!seen.insert(*index).second) {
                    throw DbError("Column listed twice: " + stmt.columns[i]);
                }
                target[i] = *index;
            }
        }

        // Build every row first, then insert. A bad value in row 3 means
        // nothing gets inserted, not rows 1 and 2.
        std::vector<std::vector<char>> encoded;
        for (const auto& values : stmt.rows) {
            if (values.size() != n) {
                throw DbError("Expected " + std::to_string(n) + " values per row, got " +
                              std::to_string(values.size()));
            }
            Tuple tuple(n);
            for (std::size_t i = 0; i < n; ++i) {
                const Column& column = schema.columns[target[i]];
                ColumnType type = check_expression(*values[i], nullptr);
                if (type != column.type) {
                    throw DbError("Column " + column.name + " is " + type_name(column.type) +
                                  ", got " + type_name(type));
                }
                tuple[target[i]] = evaluate(*values[i], nullptr, nullptr);
            }
            encoded.push_back(serialize_tuple(schema, tuple));
            if (encoded.back().size() > SlottedPage::MAX_RECORD_SIZE) {
                throw DbError("Row too large to fit in a page");
            }
        }

        for (const auto& bytes : encoded) {
            table.heap->insert(bytes);
        }
        return ExecResult{{}, {}, encoded.size()};
    }

    ExecResult operator()(const SelectStmt& stmt) {
        TableInfo& table = lookup(db, stmt.table);
        const Schema& schema = table.schema;

        check_predicate(stmt.where.get(), schema);
        ExecResult result;
        if (stmt.items.empty()) {
            for (const Column& c : schema.columns) result.column_names.push_back(c.name);
        } else {
            for (const ExprPtr& item : stmt.items) {
                check_expression(*item, &schema);
                result.column_names.push_back(to_string(*item));
            }
        }

        // Scan -> filter -> project. Step 9 turns each of these into its
        // own operator.
        TableScan scan(*table.heap);
        while (auto entry = scan.next()) {
            Tuple row = deserialize_tuple(schema, entry->second);
            if (!matches(stmt.where.get(), schema, row)) continue;

            if (stmt.items.empty()) {
                result.rows.push_back(std::move(row));
            } else {
                Tuple projected;
                for (const ExprPtr& item : stmt.items) {
                    projected.push_back(evaluate(*item, &schema, &row));
                }
                result.rows.push_back(std::move(projected));
            }
        }
        return result;
    }

    ExecResult operator()(const DeleteStmt& stmt) {
        TableInfo& table = lookup(db, stmt.table);
        require_writable(table);
        check_predicate(stmt.where.get(), table.schema);

        std::size_t deleted = 0;
        TableScan scan(*table.heap);
        while (auto entry = scan.next()) {
            Tuple row = deserialize_tuple(table.schema, entry->second);
            if (matches(stmt.where.get(), table.schema, row)) {
                table.heap->erase(entry->first);
                ++deleted;
            }
        }
        return ExecResult{{}, {}, deleted};
    }
};

}  // namespace

ExecResult execute_statement(const Statement& statement, Database& db) {
    return std::visit(Executor{db}, statement);
}
