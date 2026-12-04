#include "expression.h"

#include <cstdint>
#include <limits>
#include <optional>

#include "error.h"

std::size_t resolve_column(const Scope& scope, const std::string& table, const std::string& name) {
    std::optional<std::size_t> found;
    for (std::size_t i = 0; i < scope.size(); ++i) {
        if (scope[i].name != name) continue;
        if (!table.empty() && scope[i].table != table) continue;
        if (found) {
            throw DbError("Ambiguous column " + name + " (qualify it, e.g. " + scope[*found].table +
                          "." + name + ")");
        }
        found = i;
    }
    if (!found) {
        throw DbError("No such column: " + (table.empty() ? name : table + "." + name));
    }
    return *found;
}

namespace {

bool is_comparison(BinaryOp op) {
    switch (op) {
        case BinaryOp::Eq: case BinaryOp::NotEq: case BinaryOp::Less:
        case BinaryOp::LessEq: case BinaryOp::Greater: case BinaryOp::GreaterEq:
            return true;
        default:
            return false;
    }
}

BoundExprPtr make(ColumnType type, decltype(BoundExpr::node) node) {
    return std::make_unique<BoundExpr>(BoundExpr{type, std::move(node)});
}

// ---- Binding ----

struct Binder {
    const Scope* scope;
    const GroupedColumns* grouped;

    BoundExprPtr bind(const Expr& e) const { return bind_expression(e, scope, grouped); }

    BoundExprPtr operator()(const LiteralExpr& e) const {
        return make(type_of(e.value), BoundConstant{e.value});
    }

    BoundExprPtr operator()(const ColumnRefExpr& e) const {
        if (!scope) {
            throw DbError("Column references aren't allowed here: " + e.name);
        }
        if (grouped) {
            bool exists = false;
            for (const ScopeColumn& c : *scope) {
                if (c.name == e.name && (e.table.empty() || c.table == e.table)) exists = true;
            }
            if (!exists) {
                throw DbError("Column " + e.name +
                              " must be in GROUP BY or inside an aggregate like COUNT()");
            }
        }
        std::size_t index = resolve_column(*scope, e.table, e.name);
        return make((*scope)[index].type, BoundColumn{index});
    }

    BoundExprPtr operator()(const UnaryExpr& e) const {
        BoundExprPtr operand = bind(*e.operand);
        ColumnType t = operand->type;
        if (e.op == UnaryOp::Not) {
            if (t != ColumnType::Bool) throw DbError("NOT needs a bool, got " + type_name(t));
            return make(ColumnType::Bool, BoundUnary{e.op, std::move(operand)});
        }
        if (t != ColumnType::Int) throw DbError("Unary - needs an int, got " + type_name(t));
        return make(ColumnType::Int, BoundUnary{e.op, std::move(operand)});
    }

    BoundExprPtr operator()(const BinaryExpr& e) const {
        BoundExprPtr left = bind(*e.left);
        BoundExprPtr right = bind(*e.right);
        ColumnType l = left->type;
        ColumnType r = right->type;
        std::string op = to_string(e.op);

        ColumnType result;
        if (e.op == BinaryOp::And || e.op == BinaryOp::Or) {
            if (l != ColumnType::Bool || r != ColumnType::Bool) {
                throw DbError(op + " needs bools, got " + type_name(l) + " and " + type_name(r));
            }
            result = ColumnType::Bool;
        } else if (is_comparison(e.op)) {
            if (l != r) {
                throw DbError("Can't compare " + type_name(l) + " with " + type_name(r));
            }
            result = ColumnType::Bool;
        } else {  // arithmetic
            if (l != ColumnType::Int || r != ColumnType::Int) {
                throw DbError(op + " needs ints, got " + type_name(l) + " and " + type_name(r));
            }
            result = ColumnType::Int;
        }
        return make(result, BoundBinary{e.op, std::move(left), std::move(right)});
    }

    // Only reached if the planner didn't compute this aggregate for us.
    BoundExprPtr operator()(const AggregateExpr& e) const {
        throw DbError(to_string(e.func) +
                      "() isn't allowed here (aggregates work in SELECT, HAVING and ORDER BY, "
                      "and can't be nested)");
    }
};

// ---- Evaluation ----

int64_t arithmetic(BinaryOp op, int64_t a, int64_t b) {
    int64_t result = 0;
    switch (op) {
        case BinaryOp::Add:
            if (__builtin_add_overflow(a, b, &result)) throw DbError("Integer overflow");
            return result;
        case BinaryOp::Sub:
            if (__builtin_sub_overflow(a, b, &result)) throw DbError("Integer overflow");
            return result;
        case BinaryOp::Mul:
            if (__builtin_mul_overflow(a, b, &result)) throw DbError("Integer overflow");
            return result;
        case BinaryOp::Div:
        case BinaryOp::Mod:
            if (b == 0) throw DbError("Division by zero");
            // INT64_MIN / -1 doesn't fit in an int64 (and crashes on x86).
            if (a == std::numeric_limits<int64_t>::min() && b == -1) {
                if (op == BinaryOp::Mod) return 0;
                throw DbError("Integer overflow");
            }
            return op == BinaryOp::Div ? a / b : a % b;
        default:
            throw DbError("Not an arithmetic operator");
    }
}

bool compare(BinaryOp op, const Value& a, const Value& b) {
    // Same alternative on both sides (checked by the binder), so variant's
    // comparison operators compare the contained values.
    switch (op) {
        case BinaryOp::Eq: return a == b;
        case BinaryOp::NotEq: return a != b;
        case BinaryOp::Less: return a < b;
        case BinaryOp::LessEq: return a <= b;
        case BinaryOp::Greater: return a > b;
        case BinaryOp::GreaterEq: return a >= b;
        default: throw DbError("Not a comparison operator");
    }
}

struct Evaluator {
    const Tuple* row;

    Value operator()(const BoundConstant& e) const { return e.value; }

    Value operator()(const BoundColumn& e) const { return (*row)[e.index]; }

    Value operator()(const BoundUnary& e) const {
        Value v = evaluate(*e.operand, row);
        if (e.op == UnaryOp::Not) return !std::get<bool>(v);
        int64_t x = std::get<int64_t>(v);
        if (x == std::numeric_limits<int64_t>::min()) throw DbError("Integer overflow");
        return -x;
    }

    Value operator()(const BoundBinary& e) const {
        // AND / OR short-circuit: the right side isn't evaluated when the
        // left side already decides the answer.
        if (e.op == BinaryOp::And) {
            if (!std::get<bool>(evaluate(*e.left, row))) return false;
            return std::get<bool>(evaluate(*e.right, row));
        }
        if (e.op == BinaryOp::Or) {
            if (std::get<bool>(evaluate(*e.left, row))) return true;
            return std::get<bool>(evaluate(*e.right, row));
        }

        Value l = evaluate(*e.left, row);
        Value r = evaluate(*e.right, row);
        if (is_comparison(e.op)) return compare(e.op, l, r);
        return arithmetic(e.op, std::get<int64_t>(l), std::get<int64_t>(r));
    }
};

}  // namespace

BoundExprPtr bind_expression(const Expr& expr, const Scope* scope,
                             const GroupedColumns* grouped) {
    if (grouped) {
        // Already computed by the Aggregate operator? Then just read it.
        auto it = grouped->find(to_string(expr));
        if (it != grouped->end()) {
            return make((*scope)[it->second].type, BoundColumn{it->second});
        }
    }
    return std::visit(Binder{scope, grouped}, expr.node);
}

Value evaluate(const BoundExpr& expr, const Tuple* row) {
    return std::visit(Evaluator{row}, expr.node);
}
