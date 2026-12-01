#include "planner.h"

#include <map>
#include <set>

#include "error.h"

TableInfo& lookup_table(Catalog& catalog, const std::string& name) {
    TableInfo* table = catalog.find_table(name);
    if (!table) {
        throw DbError("No such table: " + name);
    }
    return *table;
}

namespace {

BoundExprPtr bind_condition(const Expr& expr, const Scope& scope, const char* clause) {
    BoundExprPtr bound = bind_expression(expr, &scope);
    if (bound->type != ColumnType::Bool) {
        throw DbError(std::string(clause) + " condition must be a bool, got " +
                      type_name(bound->type));
    }
    return bound;
}

// Name shown in the result header: the alias, else the column name, else
// the expression text.
std::string display_name(const SelectItem& item) {
    if (!item.alias.empty()) return item.alias;
    if (auto* ref = std::get_if<ColumnRefExpr>(&item.expr->node)) return ref->name;
    return to_string(*item.expr);
}

// ORDER BY may name a SELECT alias: `SELECT id * 2 AS x ... ORDER BY x`.
// If so, sort by that item's expression instead.
const Expr& resolve_order_expr(const Expr& expr, const SelectStmt& stmt) {
    if (auto* ref = std::get_if<ColumnRefExpr>(&expr.node); ref && ref->table.empty()) {
        for (const SelectItem& item : stmt.items) {
            if (item.alias == ref->name) return *item.expr;
        }
    }
    return expr;
}

// `a AND b AND c` -> [a, b, c]
void split_conjuncts(const Expr& expr, std::vector<const Expr*>& out) {
    auto* binary = std::get_if<BinaryExpr>(&expr.node);
    if (binary && binary->op == BinaryOp::And) {
        split_conjuncts(*binary->left, out);
        split_conjuncts(*binary->right, out);
    } else {
        out.push_back(&expr);
    }
}

bool is_comparison(BinaryOp op) {
    return op == BinaryOp::Eq || op == BinaryOp::Less || op == BinaryOp::LessEq ||
           op == BinaryOp::Greater || op == BinaryOp::GreaterEq;
}

// `5 < id` means `id > 5`.
BinaryOp flip(BinaryOp op) {
    switch (op) {
        case BinaryOp::Less: return BinaryOp::Greater;
        case BinaryOp::LessEq: return BinaryOp::GreaterEq;
        case BinaryOp::Greater: return BinaryOp::Less;
        case BinaryOp::GreaterEq: return BinaryOp::LessEq;
        default: return op;
    }
}

// The column of `table` this expression names, if it's a plain column ref.
std::optional<std::size_t> table_column(const Expr& expr, const TableInfo& table,
                                        const std::string& alias) {
    auto* ref = std::get_if<ColumnRefExpr>(&expr.node);
    if (!ref || (!ref->table.empty() && ref->table != alias)) return std::nullopt;
    return table.schema.find(ref->name);
}

// The value of an INT expression with no columns, like `5` or `2 + 3`.
// Anything else (columns, other types, 1 / 0) just isn't usable for an index.
std::optional<int64_t> constant_int(const Expr& expr) {
    try {
        BoundExprPtr bound = bind_expression(expr, nullptr);
        if (bound->type != ColumnType::Int) return std::nullopt;
        return std::get<int64_t>(evaluate(*bound, nullptr));
    } catch (const DbError&) {
        return std::nullopt;
    }
}

}  // namespace

OperatorPtr plan_table_access(TableInfo& table, const std::string& alias, const Expr* where) {
    if (where && !table.indexes.empty()) {
        // Intersect every usable condition into one range per column.
        std::vector<const Expr*> conjuncts;
        split_conjuncts(*where, conjuncts);
        std::map<std::size_t, KeyRange> ranges;
        for (const Expr* conjunct : conjuncts) {
            auto* cmp = std::get_if<BinaryExpr>(&conjunct->node);
            if (!cmp || !is_comparison(cmp->op)) continue;
            if (auto column = table_column(*cmp->left, table, alias)) {
                if (auto value = constant_int(*cmp->right)) ranges[*column].restrict(cmp->op, *value);
            } else if (auto column = table_column(*cmp->right, table, alias)) {
                if (auto value = constant_int(*cmp->left)) {
                    ranges[*column].restrict(flip(cmp->op), *value);
                }
            }
        }

        // Pick an index on a constrained column; an exact match beats a range.
        IndexInfo* best = nullptr;
        KeyRange best_range;
        for (IndexInfo* index : table.indexes) {
            auto it = ranges.find(index->column);
            if (it == ranges.end()) continue;
            auto exact = [](const KeyRange& r) { return r.empty || r.lo == r.hi; };
            if (!best || (exact(it->second) && !exact(best_range))) {
                best = index;
                best_range = it->second;
            }
        }
        if (best) return std::make_unique<IndexScanOp>(table, alias, *best, best_range);
    }
    return std::make_unique<SeqScanOp>(table, alias);
}

Plan plan_select(const SelectStmt& stmt, Catalog& catalog) {
    // FROM: start with a scan of the first table...
    std::set<std::string> aliases{stmt.from.alias};
    OperatorPtr root =
        plan_table_access(lookup_table(catalog, stmt.from.name), stmt.from.alias, stmt.where.get());

    // ...then join each further table onto everything so far (left-deep).
    for (const JoinClause& join : stmt.joins) {
        if (!aliases.insert(join.table.alias).second) {
            throw DbError("Table name " + join.table.alias +
                          " used twice in FROM (give one an alias)");
        }
        auto right =
            std::make_unique<SeqScanOp>(lookup_table(catalog, join.table.name), join.table.alias);

        Scope combined = root->output();
        combined.insert(combined.end(), right->output().begin(), right->output().end());
        BoundExprPtr on = join.on ? bind_condition(*join.on, combined, "JOIN") : nullptr;
        std::string text = join.on ? to_string(*join.on) : "";

        root = std::make_unique<NestedLoopJoinOp>(std::move(root), std::move(right), std::move(on),
                                                  text);
    }

    // WHERE
    if (stmt.where) {
        BoundExprPtr predicate = bind_condition(*stmt.where, root->output(), "WHERE");
        root = std::make_unique<FilterOp>(std::move(root), std::move(predicate),
                                          to_string(*stmt.where));
    }

    // ORDER BY (bound against the pre-projection columns)
    if (!stmt.order_by.empty()) {
        std::vector<SortKey> keys;
        std::string text;
        for (const OrderItem& item : stmt.order_by) {
            const Expr& expr = resolve_order_expr(*item.expr, stmt);
            keys.push_back({bind_expression(expr, &root->output()), item.descending});
            if (!text.empty()) text += ", ";
            text += to_string(expr) + (item.descending ? " DESC" : "");
        }
        root = std::make_unique<SortOp>(std::move(root), std::move(keys), text);
    }

    // SELECT list. For `*` the rows already have the right shape.
    std::vector<std::string> names;
    if (stmt.items.empty()) {
        for (const ScopeColumn& column : root->output()) names.push_back(column.name);
    } else {
        std::vector<BoundExprPtr> exprs;
        Scope output;
        std::string text;
        for (const SelectItem& item : stmt.items) {
            BoundExprPtr bound = bind_expression(*item.expr, &root->output());
            names.push_back(display_name(item));
            output.push_back({"", names.back(), bound->type});
            exprs.push_back(std::move(bound));
            if (!text.empty()) text += ", ";
            text += to_string(*item.expr);
        }
        root = std::make_unique<ProjectionOp>(std::move(root), std::move(exprs), std::move(output),
                                              text);
    }

    // LIMIT / OFFSET
    if (stmt.limit || stmt.offset) {
        root = std::make_unique<LimitOp>(std::move(root), stmt.limit, stmt.offset);
    }

    return Plan{std::move(root), std::move(names)};
}
