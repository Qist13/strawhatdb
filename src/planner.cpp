#include "planner.h"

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

}  // namespace

Plan plan_select(const SelectStmt& stmt, Catalog& catalog) {
    // FROM: start with a scan of the first table...
    std::set<std::string> aliases{stmt.from.alias};
    OperatorPtr root =
        std::make_unique<SeqScanOp>(lookup_table(catalog, stmt.from.name), stmt.from.alias);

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
