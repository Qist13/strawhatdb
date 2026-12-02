#include "statement.h"

#include <set>

#include "error.h"
#include "expression.h"
#include "operators.h"
#include "planner.h"

namespace {

void require_writable(const TableInfo& table) {
    if (table.is_system) {
        throw DbError("Table " + table.name + " is read-only");
    }
}

// The rows of `table` matching `where` (may be null), with their RIDs.
// Uses an index when it can.
OperatorPtr rows_matching(TableInfo& table, const Expr* where) {
    OperatorPtr source = plan_table_access(table, table.name, where);
    if (where) {
        BoundExprPtr predicate = bind_expression(*where, &source->output());
        if (predicate->type != ColumnType::Bool) {
            throw DbError("WHERE condition must be a bool");
        }
        source = std::make_unique<FilterOp>(std::move(source), std::move(predicate),
                                            to_string(*where));
    }
    return source;
}

std::vector<Row> collect(Operator& source) {
    std::vector<Row> rows;
    source.open();
    while (auto row = source.next()) rows.push_back(std::move(*row));
    return rows;
}

// One overload per statement kind; std::visit picks the right one.
struct Executor {
    Database& db;

    ExecResult operator()(const CreateTableStmt& stmt) {
        db.catalog().create_table(stmt.table, stmt.schema);
        return {};
    }

    ExecResult operator()(const CreateIndexStmt& stmt) {
        db.catalog().create_index(stmt.index, stmt.table, stmt.column);
        return {};
    }

    ExecResult operator()(const InsertStmt& stmt) {
        TableInfo& table = lookup_table(db.catalog(), stmt.table);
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
        std::vector<Tuple> tuples;
        std::vector<std::vector<char>> encoded;
        for (const auto& values : stmt.rows) {
            if (values.size() != n) {
                throw DbError("Expected " + std::to_string(n) + " values per row, got " +
                              std::to_string(values.size()));
            }
            Tuple tuple(n);
            for (std::size_t i = 0; i < n; ++i) {
                const Column& column = schema.columns[target[i]];
                BoundExprPtr value = bind_expression(*values[i], nullptr);
                if (value->type != column.type) {
                    throw DbError("Column " + column.name + " is " + type_name(column.type) +
                                  ", got " + type_name(value->type));
                }
                tuple[target[i]] = evaluate(*value, nullptr);
            }
            encoded.push_back(serialize_tuple(schema, tuple));
            if (encoded.back().size() > SlottedPage::MAX_RECORD_SIZE) {
                throw DbError("Row too large to fit in a page");
            }
            tuples.push_back(std::move(tuple));
        }

        // Store each row, then add it to every index of the table.
        for (std::size_t r = 0; r < encoded.size(); ++r) {
            RID rid = table.heap->insert(encoded[r]);
            for (IndexInfo* index : table.indexes) {
                index->tree->insert(IndexKey{std::get<int64_t>(tuples[r][index->column]), rid});
            }
        }
        return ExecResult{{}, {}, encoded.size()};
    }

    ExecResult operator()(const SelectStmt& stmt) {
        Plan plan = plan_select(stmt, db.catalog());
        ExecResult result;
        result.column_names = std::move(plan.column_names);
        plan.root->open();
        while (auto row = plan.root->next()) {
            result.rows.push_back(std::move(row->values));
        }
        return result;
    }

    ExecResult operator()(const ExplainStmt& stmt) {
        Plan plan = plan_select(stmt.select, db.catalog());
        ExecResult result;
        result.column_names = {"plan"};
        for (std::string& line : explain(*plan.root)) {
            result.rows.push_back(Tuple{std::move(line)});
        }
        return result;
    }

    ExecResult operator()(const UpdateStmt& stmt) {
        TableInfo& table = lookup_table(db.catalog(), stmt.table);
        require_writable(table);
        const Schema& schema = table.schema;
        OperatorPtr source = rows_matching(table, stmt.where.get());

        // Bind every SET against the table's columns (before anything runs).
        struct Setter {
            std::size_t column;
            BoundExprPtr value;
        };
        std::vector<Setter> setters;
        std::set<std::size_t> seen;
        for (const Assignment& a : stmt.assignments) {
            auto column = schema.find(a.column);
            if (!column) throw DbError("No column " + a.column + " in " + table.name);
            if (!seen.insert(*column).second) throw DbError("Column set twice: " + a.column);
            BoundExprPtr value = bind_expression(*a.value, &source->output());
            if (value->type != schema.columns[*column].type) {
                throw DbError("Column " + a.column + " is " +
                              type_name(schema.columns[*column].type) + ", got " +
                              type_name(value->type));
            }
            setters.push_back({*column, std::move(value)});
        }

        // Phase 1: find the rows (see DELETE for why this comes first).
        std::vector<Row> rows = collect(*source);

        // Phase 2: compute every new row. Each SET reads the *old* row, so
        // `SET a = b, b = a` swaps. An error here (1 / 0, overflow, row too
        // big) aborts before anything is written.
        std::vector<Tuple> new_rows;
        std::vector<std::vector<char>> encoded;
        for (const Row& row : rows) {
            Tuple updated = row.values;
            for (const Setter& s : setters) updated[s.column] = evaluate(*s.value, &row.values);
            encoded.push_back(serialize_tuple(schema, updated));
            if (encoded.back().size() > SlottedPage::MAX_RECORD_SIZE) {
                throw DbError("Row too large to fit in a page");
            }
            new_rows.push_back(std::move(updated));
        }

        // Phase 3: write. The row may move (new RID) if it grew, so fix up
        // each index whose key changed: either the value or the RID.
        for (std::size_t r = 0; r < rows.size(); ++r) {
            RID old_rid = *rows[r].rid;
            RID new_rid = *table.heap->update(old_rid, encoded[r]);
            for (IndexInfo* index : table.indexes) {
                IndexKey old_key{std::get<int64_t>(rows[r].values[index->column]), old_rid};
                IndexKey new_key{std::get<int64_t>(new_rows[r][index->column]), new_rid};
                if (old_key == new_key) continue;
                index->tree->erase(old_key);
                index->tree->insert(new_key);
            }
        }
        return ExecResult{{}, {}, rows.size()};
    }

    // DELETE is a scan (+ filter) whose rows get erased by RID.
    ExecResult operator()(const DeleteStmt& stmt) {
        TableInfo& table = lookup_table(db.catalog(), stmt.table);
        require_writable(table);

        // First find every row to delete, then delete them. Changing a table
        // or index while a scan is still walking it is a classic source of
        // bugs (rows skipped or visited twice), so don't.
        std::vector<Row> doomed = collect(*rows_matching(table, stmt.where.get()));

        for (const Row& row : doomed) {
            for (IndexInfo* index : table.indexes) {
                index->tree->erase(IndexKey{std::get<int64_t>(row.values[index->column]), *row.rid});
            }
            table.heap->erase(*row.rid);
        }
        return ExecResult{{}, {}, doomed.size()};
    }
};

}  // namespace

ExecResult execute_statement(const Statement& statement, Database& db) {
    return std::visit(Executor{db}, statement);
}
