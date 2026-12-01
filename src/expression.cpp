#include "expression.h"

#include <cstdint>
#include <limits>

#include "error.h"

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

bool is_arithmetic(BinaryOp op) {
    switch (op) {
        case BinaryOp::Add: case BinaryOp::Sub: case BinaryOp::Mul:
        case BinaryOp::Div: case BinaryOp::Mod:
            return true;
        default:
            return false;
    }
}

// ---- Type checking ----

struct Checker {
    const Schema* schema;

    ColumnType operator()(const LiteralExpr& e) const { return type_of(e.value); }

    ColumnType operator()(const ColumnRefExpr& e) const {
        if (!schema) {
            throw DbError("Column references aren't allowed here: " + e.name);
        }
        auto index = schema->find(e.name);
        if (!index) {
            throw DbError("No such column: " + e.name);
        }
        return schema->columns[*index].type;
    }

    ColumnType operator()(const UnaryExpr& e) const {
        ColumnType t = check_expression(*e.operand, schema);
        if (e.op == UnaryOp::Not) {
            if (t != ColumnType::Bool) throw DbError("NOT needs a bool, got " + type_name(t));
            return ColumnType::Bool;
        }
        if (t != ColumnType::Int) throw DbError("Unary - needs an int, got " + type_name(t));
        return ColumnType::Int;
    }

    ColumnType operator()(const BinaryExpr& e) const {
        ColumnType l = check_expression(*e.left, schema);
        ColumnType r = check_expression(*e.right, schema);
        std::string op = to_string(e.op);

        if (e.op == BinaryOp::And || e.op == BinaryOp::Or) {
            if (l != ColumnType::Bool || r != ColumnType::Bool) {
                throw DbError(op + " needs bools, got " + type_name(l) + " and " + type_name(r));
            }
            return ColumnType::Bool;
        }
        if (is_comparison(e.op)) {
            if (l != r) {
                throw DbError("Can't compare " + type_name(l) + " with " + type_name(r));
            }
            return ColumnType::Bool;
        }
        // arithmetic
        if (l != ColumnType::Int || r != ColumnType::Int) {
            throw DbError(op + " needs ints, got " + type_name(l) + " and " + type_name(r));
        }
        return ColumnType::Int;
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
    // Same alternative on both sides (checked earlier), so variant's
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
    const Schema* schema;
    const Tuple* row;

    Value operator()(const LiteralExpr& e) const { return e.value; }

    Value operator()(const ColumnRefExpr& e) const {
        return (*row)[*schema->find(e.name)];
    }

    Value operator()(const UnaryExpr& e) const {
        Value v = evaluate(*e.operand, schema, row);
        if (e.op == UnaryOp::Not) return !std::get<bool>(v);
        int64_t x = std::get<int64_t>(v);
        if (x == std::numeric_limits<int64_t>::min()) throw DbError("Integer overflow");
        return -x;
    }

    Value operator()(const BinaryExpr& e) const {
        // AND / OR short-circuit: the right side isn't evaluated when the
        // left side already decides the answer.
        if (e.op == BinaryOp::And) {
            if (!std::get<bool>(evaluate(*e.left, schema, row))) return false;
            return std::get<bool>(evaluate(*e.right, schema, row));
        }
        if (e.op == BinaryOp::Or) {
            if (std::get<bool>(evaluate(*e.left, schema, row))) return true;
            return std::get<bool>(evaluate(*e.right, schema, row));
        }

        Value l = evaluate(*e.left, schema, row);
        Value r = evaluate(*e.right, schema, row);
        if (is_comparison(e.op)) return compare(e.op, l, r);
        if (is_arithmetic(e.op)) {
            return arithmetic(e.op, std::get<int64_t>(l), std::get<int64_t>(r));
        }
        throw DbError("Unknown operator");
    }
};

}  // namespace

ColumnType check_expression(const Expr& expr, const Schema* schema) {
    return std::visit(Checker{schema}, expr.node);
}

Value evaluate(const Expr& expr, const Schema* schema, const Tuple* row) {
    return std::visit(Evaluator{schema, row}, expr.node);
}
